#include <mach-o/loader.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <optional>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char **environ;

#ifndef HOLOCOMPAT_PREFIX
#define HOLOCOMPAT_PREFIX "/var/jb"
#endif

namespace {

constexpr const char *kBundleID = "game.qualiarts.hololive.dreams.com";
constexpr const char *kUnityIdentifier = "com.unity3d.framework";
constexpr const char *kApplicationRoot = "/var/containers/Bundle/Application";
constexpr const char *kInstalledShim = HOLOCOMPAT_PREFIX "/usr/lib/hololive-compat/HoloCompat.dylib";
constexpr const char *kShimLoadPath = "@rpath/HoloCompat.dylib";
constexpr const char *kSwiftFoundationPath = "/usr/lib/swift/libswiftFoundation.dylib";
constexpr const char *kStateDirectory = HOLOCOMPAT_PREFIX "/var/lib/hololive-compat";
constexpr const char *kSignatureStamp = HOLOCOMPAT_PREFIX "/var/lib/hololive-compat/main-cdhash-v2";
constexpr const char *kSigningTemporary = HOLOCOMPAT_PREFIX "/var/lib/hololive-compat/signing-file";
constexpr uint32_t kIOS15 = 0x000F0000;
constexpr const char *kPriceFormatStyleSymbol =
    "_$s8StoreKit7ProductV16priceFormatStyleSo9NSDecimala10FoundationE0eF0V8CurrencyVvg";

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void log(const char *level, const std::string &message) {
    std::fprintf(stderr, "hololive-compat[%s]: %s\n", level, message.c_str());
}

std::string errnoMessage(const std::string &operation) {
    return operation + ": " + std::strerror(errno);
}

bool hasSuffix(const std::string &value, const char *suffix) {
    const size_t length = std::strlen(suffix);
    return value.size() >= length && value.compare(value.size() - length, length, suffix) == 0;
}

std::string joinPath(const std::string &left, const std::string &right) {
    return left.empty() || left.back() == '/' ? left + right : left + "/" + right;
}

void writeAll(int fd, const uint8_t *data, size_t size) {
    while (size != 0) {
        const ssize_t written = ::write(fd, data, size);
        if (written < 0) {
            if (errno == EINTR) continue;
            throw Error(errnoMessage("write"));
        }
        data += static_cast<size_t>(written);
        size -= static_cast<size_t>(written);
    }
}

void copyFileAtomic(const std::string &source, const std::string &destination) {
    const std::string temporary = destination + ".holocompat.tmp";
    ::unlink(temporary.c_str());

    const int input = ::open(source.c_str(), O_RDONLY);
    if (input < 0) throw Error(errnoMessage("open " + source));

    struct stat metadata {};
    if (::fstat(input, &metadata) != 0) {
        const int saved = errno;
        ::close(input);
        errno = saved;
        throw Error(errnoMessage("stat " + source));
    }

    const int output = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, metadata.st_mode & 07777);
    if (output < 0) {
        const int saved = errno;
        ::close(input);
        errno = saved;
        throw Error(errnoMessage("create " + temporary));
    }

    try {
        std::vector<uint8_t> buffer(1024 * 1024);
        for (;;) {
            const ssize_t count = ::read(input, buffer.data(), buffer.size());
            if (count == 0) break;
            if (count < 0) {
                if (errno == EINTR) continue;
                throw Error(errnoMessage("read " + source));
            }
            writeAll(output, buffer.data(), static_cast<size_t>(count));
        }
        if (::fsync(output) != 0) throw Error(errnoMessage("fsync " + temporary));
        (void)::fchown(output, metadata.st_uid, metadata.st_gid);
        (void)::fchmod(output, metadata.st_mode & 07777);
        ::close(input);
        ::close(output);
        if (::rename(temporary.c_str(), destination.c_str()) != 0) {
            throw Error(errnoMessage("rename " + destination));
        }
    } catch (...) {
        ::close(input);
        ::close(output);
        ::unlink(temporary.c_str());
        throw;
    }
}

bool filesEqual(const std::string &left, const std::string &right) {
    struct stat leftStat {}, rightStat {};
    if (::stat(left.c_str(), &leftStat) != 0 || ::stat(right.c_str(), &rightStat) != 0) return false;
    if (leftStat.st_size != rightStat.st_size) return false;

    const int leftFd = ::open(left.c_str(), O_RDONLY);
    const int rightFd = ::open(right.c_str(), O_RDONLY);
    if (leftFd < 0 || rightFd < 0) {
        if (leftFd >= 0) ::close(leftFd);
        if (rightFd >= 0) ::close(rightFd);
        return false;
    }

    std::vector<uint8_t> a(256 * 1024), b(256 * 1024);
    bool equal = true;
    for (;;) {
        const ssize_t an = ::read(leftFd, a.data(), a.size());
        const ssize_t bn = ::read(rightFd, b.data(), b.size());
        if (an != bn || an < 0 || (an > 0 && std::memcmp(a.data(), b.data(), static_cast<size_t>(an)) != 0)) {
            equal = false;
            break;
        }
        if (an == 0) break;
    }
    ::close(leftFd);
    ::close(rightFd);
    return equal;
}

class Mapping {
public:
    explicit Mapping(const std::string &path, bool writable) : path_(path) {
        fd_ = ::open(path.c_str(), writable ? O_RDWR : O_RDONLY);
        if (fd_ < 0) throw Error(errnoMessage("open " + path));
        struct stat metadata {};
        if (::fstat(fd_, &metadata) != 0) throw Error(errnoMessage("stat " + path));
        size_ = static_cast<size_t>(metadata.st_size);
        if (size_ == 0) throw Error("empty file: " + path);
        data_ = static_cast<uint8_t *>(::mmap(nullptr, size_, writable ? (PROT_READ | PROT_WRITE) : PROT_READ,
                                               writable ? MAP_SHARED : MAP_PRIVATE, fd_, 0));
        if (data_ == MAP_FAILED) {
            data_ = nullptr;
            throw Error(errnoMessage("mmap " + path));
        }
        writable_ = writable;
    }

    ~Mapping() {
        if (data_) ::munmap(data_, size_);
        if (fd_ >= 0) ::close(fd_);
    }

    Mapping(const Mapping &) = delete;
    Mapping &operator=(const Mapping &) = delete;

    uint8_t *data() const { return data_; }
    size_t size() const { return size_; }

    void commit() {
        if (!writable_) return;
        if (::msync(data_, size_, MS_SYNC) != 0) throw Error(errnoMessage("msync " + path_));
        if (::fsync(fd_) != 0) throw Error(errnoMessage("fsync " + path_));
    }

private:
    std::string path_;
    int fd_ = -1;
    uint8_t *data_ = nullptr;
    size_t size_ = 0;
    bool writable_ = false;
};

struct ChainedFixupsHeader {
    uint32_t fixupsVersion;
    uint32_t startsOffset;
    uint32_t importsOffset;
    uint32_t symbolsOffset;
    uint32_t importsCount;
    uint32_t importsFormat;
    uint32_t symbolsFormat;
};

struct Dependency {
    std::string path;
    uint32_t ordinal;
};

struct ImportRecord {
    uint8_t *raw;
    uint32_t format;
    std::string name;
};

uint64_t loadWord(const uint8_t *address, size_t size) {
    uint64_t value = 0;
    std::memcpy(&value, address, size);
    return value;
}

void storeWord(uint8_t *address, size_t size, uint64_t value) {
    std::memcpy(address, &value, size);
}

uint32_t importOrdinal(const ImportRecord &record) {
    const uint64_t raw = loadWord(record.raw, record.format == 3 ? 8 : 4);
    return static_cast<uint32_t>(raw & (record.format == 3 ? 0xFFFFu : 0xFFu));
}

void setImportOrdinal(const ImportRecord &record, uint32_t ordinal) {
    const size_t size = record.format == 3 ? 8 : 4;
    uint64_t raw = loadWord(record.raw, size);
    const uint64_t mask = record.format == 3 ? 0xFFFFu : 0xFFu;
    raw = (raw & ~mask) | (ordinal & mask);
    storeWord(record.raw, size, raw);
}

void setWeakImport(const ImportRecord &record) {
    const size_t size = record.format == 3 ? 8 : 4;
    uint64_t raw = loadWord(record.raw, size);
    raw |= record.format == 3 ? (1ull << 16) : (1ull << 8);
    storeWord(record.raw, size, raw);
}

void clearWeakImport(const ImportRecord &record) {
    const size_t size = record.format == 3 ? 8 : 4;
    uint64_t raw = loadWord(record.raw, size);
    raw &= ~(record.format == 3 ? (1ull << 16) : (1ull << 8));
    storeWord(record.raw, size, raw);
}

bool isWeakImport(const ImportRecord &record) {
    const uint64_t raw = loadWord(record.raw, record.format == 3 ? 8 : 4);
    return (raw & (record.format == 3 ? (1ull << 16) : (1ull << 8))) != 0;
}

class MachImage {
public:
    MachImage(uint8_t *base, size_t size) : base_(base), size_(size) {
        if (size < sizeof(mach_header_64)) throw Error("truncated Mach-O header");
        header_ = reinterpret_cast<mach_header_64 *>(base);
        if (header_->magic != MH_MAGIC_64 || header_->cputype != CPU_TYPE_ARM64) {
            throw Error("unsupported Mach-O (requires thin arm64)");
        }
        parseCommands();
    }

    bool patch() {
        bool changed = lowerMinimumVersion();
        std::vector<ImportRecord> imports = chainedImports();
        if (imports.empty()) return changed;

        bool needsShim = false;
        bool needsSwiftFoundation = false;
        for (const ImportRecord &record : imports) {
            const std::string library = libraryForOrdinal(importOrdinal(record));
            if (needsCompatibilityShim(record.name)) needsShim = true;
            if (isFoundation(library) && isSwiftSymbol(record.name)) needsSwiftFoundation = true;
        }

        uint32_t shimOrdinal = 0;
        uint32_t swiftFoundationOrdinal = 0;
        if (needsShim) shimOrdinal = ensureDependency(kShimLoadPath, LC_LOAD_DYLIB, changed);
        if (needsSwiftFoundation) swiftFoundationOrdinal = ensureDependency(kSwiftFoundationPath, LC_LOAD_DYLIB, changed);
        const uint32_t objcOrdinal = ordinalForLibrary("/usr/lib/libobjc.A.dylib");

        for (const ImportRecord &record : imports) {
            const std::string library = libraryForOrdinal(importOrdinal(record));
            if (needsCompatibilityShim(record.name)) {
                if (shimOrdinal == 0) throw Error("missing compatibility shim ordinal");
                if (importOrdinal(record) != shimOrdinal) {
                    setImportOrdinal(record, shimOrdinal);
                    changed = true;
                }
                if (isWeakImport(record)) {
                    clearWeakImport(record);
                    changed = true;
                }
                continue;
            }
            if (isFoundation(library) && isSwiftSymbol(record.name)) {
                if (swiftFoundationOrdinal == 0) throw Error("missing Swift Foundation ordinal");
                if (importOrdinal(record) != swiftFoundationOrdinal) {
                    setImportOrdinal(record, swiftFoundationOrdinal);
                    changed = true;
                }
                continue;
            }
            if (record.name == "_OBJC_EHTYPE_$_NSException") {
                if (objcOrdinal == 0) throw Error("NSException compatibility needs libobjc dependency");
                constexpr const char replacement[] = "_OBJC_EHTYPE_id";
                if (sizeof(replacement) > record.name.size() + 1) throw Error("exception alias does not fit symbol slot");
                std::memset(symbolAddress(record), 0, record.name.size() + 1);
                std::memcpy(symbolAddress(record), replacement, sizeof(replacement));
                setImportOrdinal(record, objcOrdinal);
                changed = true;
                continue;
            }
            if (isStoreKit(library) && !isWeakImport(record)) {
                setWeakImport(record);
                changed = true;
            }
        }
        return changed;
    }

private:
    uint8_t *base_;
    size_t size_;
    mach_header_64 *header_ = nullptr;
    linkedit_data_command *fixups_ = nullptr;
    std::vector<Dependency> dependencies_;
    size_t firstSectionOffset_ = SIZE_MAX;
    ChainedFixupsHeader *fixupsHeader_ = nullptr;
    uint8_t *symbolsBase_ = nullptr;

    static bool isObjCHelper(const std::string &name) {
        return name == "_objc_claimAutoreleasedReturnValue" ||
               name.rfind("_objc_retain_x", 0) == 0 ||
               name.rfind("_objc_release_x", 0) == 0;
    }

    static bool needsCompatibilityShim(const std::string &name) {
        return isObjCHelper(name) || name == kPriceFormatStyleSymbol;
    }

    static bool isSwiftSymbol(const std::string &name) {
        return name.rfind("_$s", 0) == 0;
    }

    static bool isFoundation(const std::string &path) {
        return path.find("/Foundation.framework/Foundation") != std::string::npos;
    }

    static bool isStoreKit(const std::string &path) {
        return path.find("/StoreKit.framework/StoreKit") != std::string::npos;
    }

    void checkRange(size_t offset, size_t length, const char *description) const {
        if (offset > size_ || length > size_ - offset) throw Error(std::string("out-of-range ") + description);
    }

    void parseCommands() {
        checkRange(sizeof(mach_header_64), header_->sizeofcmds, "load commands");
        uint8_t *cursor = base_ + sizeof(mach_header_64);
        uint32_t ordinal = 0;
        for (uint32_t index = 0; index < header_->ncmds; ++index) {
            const size_t offset = static_cast<size_t>(cursor - base_);
            checkRange(offset, sizeof(load_command), "load command");
            auto *command = reinterpret_cast<load_command *>(cursor);
            if (command->cmdsize < sizeof(load_command)) throw Error("invalid load command size");
            checkRange(offset, command->cmdsize, "load command body");

            if (isDylibLoadCommand(command->cmd)) {
                auto *dylib = reinterpret_cast<dylib_command *>(command);
                if (dylib->dylib.name.offset >= command->cmdsize) throw Error("invalid dylib name offset");
                const char *name = reinterpret_cast<const char *>(cursor + dylib->dylib.name.offset);
                const size_t capacity = command->cmdsize - dylib->dylib.name.offset;
                if (std::memchr(name, '\0', capacity) == nullptr) throw Error("unterminated dylib name");
                dependencies_.push_back({name, ++ordinal});
            } else if (command->cmd == LC_DYLD_CHAINED_FIXUPS) {
                fixups_ = reinterpret_cast<linkedit_data_command *>(command);
            }

            if (command->cmd == LC_SEGMENT_64) {
                auto *segment = reinterpret_cast<segment_command_64 *>(command);
                const size_t sectionsSize = static_cast<size_t>(segment->nsects) * sizeof(section_64);
                if (sizeof(segment_command_64) + sectionsSize > command->cmdsize) throw Error("invalid section table");
                auto *sections = reinterpret_cast<section_64 *>(segment + 1);
                for (uint32_t sectionIndex = 0; sectionIndex < segment->nsects; ++sectionIndex) {
                    if (sections[sectionIndex].offset != 0) {
                        firstSectionOffset_ = std::min(firstSectionOffset_, static_cast<size_t>(sections[sectionIndex].offset));
                    }
                }
            }
            cursor += command->cmdsize;
        }
        if (cursor != base_ + sizeof(mach_header_64) + header_->sizeofcmds) {
            throw Error("load command size mismatch");
        }
    }

    static bool isDylibLoadCommand(uint32_t command) {
        return command == LC_LOAD_DYLIB || command == LC_LOAD_WEAK_DYLIB ||
               command == LC_REEXPORT_DYLIB || command == LC_LOAD_UPWARD_DYLIB;
    }

    bool lowerMinimumVersion() {
        bool changed = false;
        uint8_t *cursor = base_ + sizeof(mach_header_64);
        for (uint32_t index = 0; index < header_->ncmds; ++index) {
            auto *command = reinterpret_cast<load_command *>(cursor);
            if (command->cmd == LC_BUILD_VERSION) {
                auto *version = reinterpret_cast<build_version_command *>(command);
                if (version->platform == PLATFORM_IOS && version->minos > kIOS15) {
                    version->minos = kIOS15;
                    changed = true;
                }
            } else if (command->cmd == LC_VERSION_MIN_IPHONEOS) {
                auto *version = reinterpret_cast<version_min_command *>(command);
                if (version->version > kIOS15) {
                    version->version = kIOS15;
                    changed = true;
                }
            }
            cursor += command->cmdsize;
        }
        return changed;
    }

    std::vector<ImportRecord> chainedImports() {
        if (fixups_ == nullptr) return {};
        checkRange(fixups_->dataoff, fixups_->datasize, "chained fixups");
        if (fixups_->datasize < sizeof(ChainedFixupsHeader)) throw Error("truncated chained fixups header");
        uint8_t *fixupsBase = base_ + fixups_->dataoff;
        fixupsHeader_ = reinterpret_cast<ChainedFixupsHeader *>(fixupsBase);
        if (fixupsHeader_->fixupsVersion != 0 || fixupsHeader_->symbolsFormat != 0) {
            throw Error("unsupported chained fixups encoding");
        }

        size_t stride = 0;
        switch (fixupsHeader_->importsFormat) {
            case 1: stride = 4; break;
            case 2: stride = 8; break;
            case 3: stride = 16; break;
            default: throw Error("unsupported chained import format");
        }

        const size_t importsBytes = static_cast<size_t>(fixupsHeader_->importsCount) * stride;
        if (fixupsHeader_->importsOffset > fixups_->datasize || importsBytes > fixups_->datasize - fixupsHeader_->importsOffset) {
            throw Error("out-of-range chained imports");
        }
        if (fixupsHeader_->symbolsOffset >= fixups_->datasize) throw Error("out-of-range chained symbols");
        symbolsBase_ = fixupsBase + fixupsHeader_->symbolsOffset;
        const size_t symbolsSize = fixups_->datasize - fixupsHeader_->symbolsOffset;

        std::vector<ImportRecord> result;
        result.reserve(fixupsHeader_->importsCount);
        for (uint32_t index = 0; index < fixupsHeader_->importsCount; ++index) {
            uint8_t *entry = fixupsBase + fixupsHeader_->importsOffset + static_cast<size_t>(index) * stride;
            const uint64_t raw = loadWord(entry, fixupsHeader_->importsFormat == 3 ? 8 : 4);
            const uint32_t nameOffset = fixupsHeader_->importsFormat == 3
                ? static_cast<uint32_t>(raw >> 32)
                : static_cast<uint32_t>(raw >> 9);
            if (nameOffset >= symbolsSize) throw Error("out-of-range import name");
            const char *name = reinterpret_cast<const char *>(symbolsBase_ + nameOffset);
            if (std::memchr(name, '\0', symbolsSize - nameOffset) == nullptr) throw Error("unterminated import name");
            result.push_back({entry, fixupsHeader_->importsFormat, name});
        }
        return result;
    }

    uint8_t *symbolAddress(const ImportRecord &record) const {
        if (symbolsBase_ == nullptr) throw Error("missing chained symbol pool");
        const uint64_t raw = loadWord(record.raw, record.format == 3 ? 8 : 4);
        const uint32_t nameOffset = record.format == 3
            ? static_cast<uint32_t>(raw >> 32)
            : static_cast<uint32_t>(raw >> 9);
        return symbolsBase_ + nameOffset;
    }

    std::string libraryForOrdinal(uint32_t ordinal) const {
        if (ordinal == 0 || ordinal > dependencies_.size()) return {};
        return dependencies_[ordinal - 1].path;
    }

    uint32_t ordinalForLibrary(const std::string &path) const {
        for (const Dependency &dependency : dependencies_) {
            if (dependency.path == path) return dependency.ordinal;
        }
        return 0;
    }

    uint32_t ensureDependency(const std::string &path, uint32_t commandType, bool &changed) {
        if (const uint32_t existing = ordinalForLibrary(path); existing != 0) return existing;
        if (dependencies_.size() >= 0xFE) throw Error("too many dylib dependencies for chained import format");
        if (firstSectionOffset_ == SIZE_MAX) throw Error("cannot locate Mach-O header padding");

        const size_t pathBytes = path.size() + 1;
        const size_t commandSize = (sizeof(dylib_command) + pathBytes + 7u) & ~size_t(7u);
        const size_t commandOffset = sizeof(mach_header_64) + header_->sizeofcmds;
        if (commandOffset + commandSize > firstSectionOffset_) throw Error("insufficient Mach-O header padding");
        checkRange(commandOffset, commandSize, "new dylib command");
        for (size_t index = 0; index < commandSize; ++index) {
            if (base_[commandOffset + index] != 0) throw Error("nonzero data in Mach-O header padding");
        }

        auto *command = reinterpret_cast<dylib_command *>(base_ + commandOffset);
        std::memset(command, 0, commandSize);
        command->cmd = commandType;
        command->cmdsize = static_cast<uint32_t>(commandSize);
        command->dylib.name.offset = sizeof(dylib_command);
        std::memcpy(reinterpret_cast<uint8_t *>(command) + sizeof(dylib_command), path.c_str(), pathBytes);
        header_->ncmds += 1;
        header_->sizeofcmds += static_cast<uint32_t>(commandSize);
        const uint32_t ordinal = static_cast<uint32_t>(dependencies_.size() + 1);
        dependencies_.push_back({path, ordinal});
        changed = true;
        return ordinal;
    }
};

bool isMachO(const std::string &path) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    uint32_t magic = 0;
    const ssize_t count = ::read(fd, &magic, sizeof(magic));
    ::close(fd);
    return count == sizeof(magic) && magic == MH_MAGIC_64;
}

bool patchMachOFile(const std::string &path) {
    if (!isMachO(path)) return false;
    const std::string temporary = path + ".holocompat.tmp";
    copyFileAtomic(path, temporary);
    bool changed = false;
    try {
        Mapping mapping(temporary, true);
        MachImage image(mapping.data(), mapping.size());
        changed = image.patch();
        if (changed) mapping.commit();
    } catch (...) {
        ::unlink(temporary.c_str());
        throw;
    }

    if (!changed) {
        ::unlink(temporary.c_str());
        return false;
    }
    if (::rename(temporary.c_str(), path.c_str()) != 0) {
        ::unlink(temporary.c_str());
        throw Error(errnoMessage("replace " + path));
    }
    log("info", "patched Mach-O " + path);
    return true;
}

uint64_t readBigEndian(const uint8_t *bytes, size_t length) {
    if (length == 0 || length > 8) throw Error("invalid big-endian integer width");
    uint64_t value = 0;
    for (size_t index = 0; index < length; ++index) value = (value << 8) | bytes[index];
    return value;
}

struct PlistStringLocation {
    uint8_t *marker = nullptr;
    uint8_t *countBytes = nullptr;
    size_t countWidth = 0;
    uint8_t *characters = nullptr;
    size_t length = 0;
    bool utf16 = false;
};

class BinaryPropertyList {
public:
    BinaryPropertyList(uint8_t *data, size_t size) : data_(data), size_(size) {
        if (size < 40 || std::memcmp(data, "bplist00", 8) != 0) throw Error("not a binary plist");
        const uint8_t *trailer = data + size - 32;
        offsetWidth_ = trailer[6];
        referenceWidth_ = trailer[7];
        objectCount_ = readBigEndian(trailer + 8, 8);
        topObject_ = readBigEndian(trailer + 16, 8);
        offsetTable_ = readBigEndian(trailer + 24, 8);
        if (offsetWidth_ == 0 || offsetWidth_ > 8 || referenceWidth_ == 0 || referenceWidth_ > 8 ||
            objectCount_ == 0 || topObject_ >= objectCount_ || offsetTable_ > size_ ||
            objectCount_ > (size_ - offsetTable_) / offsetWidth_) {
            throw Error("invalid binary plist trailer");
        }
    }

    std::optional<PlistStringLocation> dictionaryString(const std::string &key) const {
        uint8_t *dictionary = object(topObject_);
        if ((*dictionary >> 4) != 0xD) return std::nullopt;
        const auto [count, refs] = objectLength(dictionary);
        const size_t referencesBytes = count * referenceWidth_ * 2;
        check(refs, referencesBytes, "dictionary references");
        for (size_t index = 0; index < count; ++index) {
            const uint64_t keyReference = readBigEndian(refs + index * referenceWidth_, referenceWidth_);
            const uint64_t valueReference = readBigEndian(refs + (count + index) * referenceWidth_, referenceWidth_);
            const auto keyLocation = stringObject(keyReference);
            if (!keyLocation || decode(*keyLocation) != key) continue;
            return stringObject(valueReference);
        }
        return std::nullopt;
    }

    static std::string decode(const PlistStringLocation &location) {
        std::string result;
        result.reserve(location.length);
        if (!location.utf16) {
            result.assign(reinterpret_cast<const char *>(location.characters), location.length);
            return result;
        }
        for (size_t index = 0; index < location.length; ++index) {
            const uint16_t character = static_cast<uint16_t>(location.characters[index * 2] << 8) |
                                       location.characters[index * 2 + 1];
            if (character > 0x7F) return {};
            result.push_back(static_cast<char>(character));
        }
        return result;
    }

    static void replace(PlistStringLocation &location, const std::string &replacement) {
        if (replacement.size() > location.length) throw Error("replacement plist string does not fit");
        if (location.countWidth == 0) {
            if (replacement.size() >= 15) throw Error("replacement needs an extended plist length");
            *location.marker = static_cast<uint8_t>((*location.marker & 0xF0) | replacement.size());
        } else {
            uint64_t value = replacement.size();
            for (size_t index = 0; index < location.countWidth; ++index) {
                location.countBytes[location.countWidth - index - 1] = static_cast<uint8_t>(value & 0xFF);
                value >>= 8;
            }
        }
        const size_t byteLength = location.length * (location.utf16 ? 2 : 1);
        std::memset(location.characters, 0, byteLength);
        if (location.utf16) {
            for (size_t index = 0; index < replacement.size(); ++index) {
                location.characters[index * 2 + 1] = static_cast<uint8_t>(replacement[index]);
            }
        } else {
            std::memcpy(location.characters, replacement.data(), replacement.size());
        }
        location.length = replacement.size();
    }

private:
    uint8_t *data_;
    size_t size_;
    size_t offsetWidth_ = 0;
    size_t referenceWidth_ = 0;
    uint64_t objectCount_ = 0;
    uint64_t topObject_ = 0;
    uint64_t offsetTable_ = 0;

    void check(const uint8_t *address, size_t length, const char *description) const {
        if (address < data_ || static_cast<size_t>(address - data_) > size_ ||
            length > size_ - static_cast<size_t>(address - data_)) {
            throw Error(std::string("out-of-range plist ") + description);
        }
    }

    uint8_t *object(uint64_t reference) const {
        if (reference >= objectCount_) throw Error("invalid plist object reference");
        const uint8_t *entry = data_ + offsetTable_ + reference * offsetWidth_;
        const uint64_t offset = readBigEndian(entry, offsetWidth_);
        if (offset >= size_) throw Error("invalid plist object offset");
        return data_ + offset;
    }

    std::pair<size_t, uint8_t *> objectLength(uint8_t *marker) const {
        check(marker, 1, "object marker");
        const uint8_t inlineLength = *marker & 0x0F;
        if (inlineLength != 0x0F) return {inlineLength, marker + 1};
        check(marker + 1, 1, "length marker");
        if ((marker[1] >> 4) != 0x1) throw Error("invalid extended plist length");
        const size_t width = size_t(1) << (marker[1] & 0x0F);
        check(marker + 2, width, "extended length");
        return {static_cast<size_t>(readBigEndian(marker + 2, width)), marker + 2 + width};
    }

    std::optional<PlistStringLocation> stringObject(uint64_t reference) const {
        uint8_t *marker = object(reference);
        const uint8_t type = *marker >> 4;
        if (type != 0x5 && type != 0x6) return std::nullopt;
        const auto [length, characters] = objectLength(marker);
        const bool utf16 = type == 0x6;
        check(characters, length * (utf16 ? 2 : 1), "string");
        PlistStringLocation result;
        result.marker = marker;
        result.characters = characters;
        result.length = length;
        result.utf16 = utf16;
        if ((*marker & 0x0F) == 0x0F) {
            result.countWidth = size_t(1) << (marker[1] & 0x0F);
            result.countBytes = marker + 2;
        }
        return result;
    }
};

std::optional<std::pair<size_t, size_t>> xmlStringRange(const std::string &plist, const std::string &key) {
    const std::string keyTag = "<key>" + key + "</key>";
    const size_t keyPosition = plist.find(keyTag);
    if (keyPosition == std::string::npos) return std::nullopt;
    const size_t open = plist.find("<string>", keyPosition + keyTag.size());
    if (open == std::string::npos) return std::nullopt;
    const size_t begin = open + 8;
    const size_t end = plist.find("</string>", begin);
    if (end == std::string::npos) return std::nullopt;
    return std::pair<size_t, size_t>{begin, end};
}

std::optional<std::string> plistString(const std::string &path, const std::string &key) {
    Mapping mapping(path, false);
    if (mapping.size() >= 8 && std::memcmp(mapping.data(), "bplist00", 8) == 0) {
        BinaryPropertyList plist(mapping.data(), mapping.size());
        const auto location = plist.dictionaryString(key);
        if (!location) return std::nullopt;
        return BinaryPropertyList::decode(*location);
    }
    const std::string xml(reinterpret_cast<const char *>(mapping.data()), mapping.size());
    const auto range = xmlStringRange(xml, key);
    if (!range) return std::nullopt;
    return xml.substr(range->first, range->second - range->first);
}

void writeFileAtomic(const std::string &path, const uint8_t *bytes, size_t size) {
    const std::string temporary = path + ".holocompat.tmp";
    struct stat metadata {};
    if (::stat(path.c_str(), &metadata) != 0) throw Error(errnoMessage("stat " + path));
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, metadata.st_mode & 07777);
    if (fd < 0) throw Error(errnoMessage("create " + temporary));
    try {
        writeAll(fd, bytes, size);
        if (::fsync(fd) != 0) throw Error(errnoMessage("fsync " + temporary));
        (void)::fchown(fd, metadata.st_uid, metadata.st_gid);
        (void)::fchmod(fd, metadata.st_mode & 07777);
        if (::close(fd) != 0) throw Error(errnoMessage("close " + temporary));
        if (::rename(temporary.c_str(), path.c_str()) != 0) throw Error(errnoMessage("replace " + path));
    } catch (...) {
        ::close(fd);
        ::unlink(temporary.c_str());
        throw;
    }
}

bool lowerPlistMinimum(const std::string &path) {
    const auto current = plistString(path, "MinimumOSVersion");
    if (!current || std::strtod(current->c_str(), nullptr) <= 15.0) return false;

    Mapping original(path, false);
    if (original.size() >= 8 && std::memcmp(original.data(), "bplist00", 8) == 0) {
        const std::string temporary = path + ".holocompat.binary";
        copyFileAtomic(path, temporary);
        try {
            Mapping writable(temporary, true);
            BinaryPropertyList plist(writable.data(), writable.size());
            auto location = plist.dictionaryString("MinimumOSVersion");
            if (!location) throw Error("missing MinimumOSVersion in " + path);
            BinaryPropertyList::replace(*location, "15.0");
            writable.commit();
        } catch (...) {
            ::unlink(temporary.c_str());
            throw;
        }
        if (::rename(temporary.c_str(), path.c_str()) != 0) {
            ::unlink(temporary.c_str());
            throw Error(errnoMessage("replace " + path));
        }
    } else {
        std::string xml(reinterpret_cast<const char *>(original.data()), original.size());
        const auto range = xmlStringRange(xml, "MinimumOSVersion");
        if (!range) throw Error("missing MinimumOSVersion in " + path);
        xml.replace(range->first, range->second - range->first, "15.0");
        writeFileAtomic(path, reinterpret_cast<const uint8_t *>(xml.data()), xml.size());
    }
    log("info", "lowered MinimumOSVersion in " + path);
    return true;
}

bool patchBundle(const std::string &bundle, const std::string &shim, bool signAfterPatch);

int runProcess(const std::vector<std::string> &arguments) {
    if (arguments.empty()) return EINVAL;
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (const std::string &argument : arguments) argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int spawned = ::posix_spawn(&pid, arguments[0].c_str(), nullptr, nullptr, argv.data(), environ);
    if (spawned != 0) return spawned;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return errno;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

std::pair<int, std::string> runProcessCapture(const std::vector<std::string> &arguments) {
    if (arguments.empty()) return {EINVAL, {}};
    int outputPipe[2];
    if (::pipe(outputPipe) != 0) return {errno, {}};

    posix_spawn_file_actions_t actions;
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawn_file_actions_adddup2(&actions, outputPipe[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_addclose(&actions, outputPipe[0]);
    ::posix_spawn_file_actions_addclose(&actions, outputPipe[1]);

    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (const std::string &argument : arguments) argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);

    pid_t pid = 0;
    const int spawned = ::posix_spawn(&pid, arguments[0].c_str(), &actions, nullptr, argv.data(), environ);
    ::posix_spawn_file_actions_destroy(&actions);
    ::close(outputPipe[1]);
    if (spawned != 0) {
        ::close(outputPipe[0]);
        return {spawned, {}};
    }

    std::string output;
    char buffer[4096];
    int readError = 0;
    for (;;) {
        const ssize_t count = ::read(outputPipe[0], buffer, sizeof(buffer));
        if (count > 0) {
            output.append(buffer, static_cast<size_t>(count));
        } else if (count == 0) {
            break;
        } else if (errno != EINTR) {
            readError = errno;
            break;
        }
    }
    ::close(outputPipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return {errno, std::move(output)};
    }
    if (readError != 0) return {readError, std::move(output)};
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128, std::move(output)};
}

std::vector<std::string> machOFiles(const std::string &root) {
    std::vector<std::string> files;
    std::vector<std::string> directories = {root};
    while (!directories.empty()) {
        const std::string directory = std::move(directories.back());
        directories.pop_back();
        DIR *handle = ::opendir(directory.c_str());
        if (!handle) throw Error(errnoMessage("open directory " + directory));
        while (dirent *entry = ::readdir(handle)) {
            if (entry->d_name[0] == '.') continue;
            const std::string path = joinPath(directory, entry->d_name);
            struct stat metadata {};
            if (::lstat(path.c_str(), &metadata) != 0) {
                ::closedir(handle);
                throw Error(errnoMessage("stat " + path));
            }
            if (S_ISDIR(metadata.st_mode)) {
                directories.push_back(path);
            } else if (S_ISREG(metadata.st_mode) && isMachO(path)) {
                files.push_back(path);
            }
        }
        ::closedir(handle);
    }
    return files;
}

const char *installedLdid() {
    const char *candidates[] = {"/var/jb/usr/bin/ldid", "/usr/bin/ldid"};
    for (const char *candidate : candidates) {
        if (::access(candidate, X_OK) == 0) return candidate;
    }
    return nullptr;
}

std::string mainExecutablePath(const std::string &bundle) {
    const auto executable = plistString(joinPath(bundle, "Info.plist"), "CFBundleExecutable");
    if (!executable || executable->empty()) throw Error("missing CFBundleExecutable in " + bundle);
    return joinPath(bundle, *executable);
}

std::string codeDirectoryHash(const std::string &ldid, const std::string &path) {
    const auto [status, output] = runProcessCapture({ldid, "-h", path});
    if (status != 0) throw Error("ldid could not read the code hash for " + path);
    constexpr const char *marker = "CDHash=";
    const size_t begin = output.rfind(marker);
    if (begin == std::string::npos) throw Error("ldid did not report a code hash for " + path);
    const size_t value = begin + std::strlen(marker);
    const size_t end = output.find_first_of("\r\n", value);
    const std::string hash = output.substr(value, end == std::string::npos ? end : end - value);
    if (hash.size() != 40 || !std::all_of(hash.begin(), hash.end(), [](char character) {
            return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
                   (character >= 'A' && character <= 'F');
        })) {
        throw Error("ldid reported an invalid code hash for " + path);
    }
    return hash;
}

std::optional<std::string> readSignatureStamp() {
    const int fd = ::open(kSignatureStamp, O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) return std::nullopt;
        throw Error(errnoMessage("open signature stamp"));
    }
    char bytes[64];
    const ssize_t count = ::read(fd, bytes, sizeof(bytes));
    const int saved = errno;
    ::close(fd);
    if (count < 0) {
        errno = saved;
        throw Error(errnoMessage("read signature stamp"));
    }
    return std::string(bytes, static_cast<size_t>(count));
}

bool signatureStampMatches(const std::string &bundle) {
    const auto stamp = readSignatureStamp();
    if (!stamp) return false;
    const char *ldid = installedLdid();
    if (!ldid) throw Error("ldid is required to verify the application signature state");
    return *stamp == codeDirectoryHash(ldid, mainExecutablePath(bundle));
}

void saveSignatureStamp(const std::string &bundle) {
    const char *ldid = installedLdid();
    if (!ldid) throw Error("ldid is required to record the application signature state");
    const std::string hash = codeDirectoryHash(ldid, mainExecutablePath(bundle));
    if (::mkdir(kStateDirectory, 0755) != 0 && errno != EEXIST) {
        throw Error(errnoMessage("create signature state directory"));
    }
    const std::string temporary = std::string(kSignatureStamp) + ".tmp";
    ::unlink(temporary.c_str());
    int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) throw Error(errnoMessage("create signature stamp"));
    try {
        writeAll(fd, reinterpret_cast<const uint8_t *>(hash.data()), hash.size());
        if (::fsync(fd) != 0) throw Error(errnoMessage("fsync signature stamp"));
        const int closeResult = ::close(fd);
        fd = -1;
        if (closeResult != 0) throw Error(errnoMessage("close signature stamp"));
        if (::rename(temporary.c_str(), kSignatureStamp) != 0) throw Error(errnoMessage("replace signature stamp"));
    } catch (...) {
        if (fd >= 0) ::close(fd);
        ::unlink(temporary.c_str());
        throw;
    }
}


void trustBundle(const std::string &bundle) {
    const char *jbctlCandidates[] = {"/var/jb/basebin/jbctl", "/usr/bin/jbctl"};
    const char *ldid = installedLdid();
    const char *jbctl = nullptr;
    for (const char *candidate : jbctlCandidates) {
        if (::access(candidate, X_OK) == 0) {
            jbctl = candidate;
            break;
        }
    }
    if (!ldid) throw Error("ldid is required to add the modified application to the jailbreak trust cache");
    if (!jbctl) {
        log("warning", "jbctl is unavailable; AppSync or equivalent code-signing support is required");
        return;
    }

    size_t trusted = 0;
    for (const std::string &path : machOFiles(bundle)) {
        const std::string hash = codeDirectoryHash(ldid, path);
        const int status = runProcess({jbctl, "trustcache", "add", hash});
        if (status != 0) throw Error("jbctl failed to trust " + path + " with status " + std::to_string(status));
        ++trusted;
    }
    log("info", "added " + std::to_string(trusted) + " code signatures to the jailbreak trust cache");
}

void addUnique(std::vector<std::string> &paths, const std::string &path) {
    if (std::find(paths.begin(), paths.end(), path) == paths.end()) paths.push_back(path);
}

std::string codeDirectoryIdentifier(const std::string &ldid, const std::string &path) {
    if (hasSuffix(path, "/UnityFramework.framework/UnityFramework")) return kUnityIdentifier;
    if (hasSuffix(path, "/hololiveDreams")) return kBundleID;
    const auto [status, output] = runProcessCapture({ldid, "-h", path});
    if (status != 0) throw Error("ldid could not read the code identifier for " + path);
    constexpr const char *marker = "Identifier=";
    const size_t begin = output.rfind(marker);
    if (begin == std::string::npos) throw Error("ldid did not report a code identifier for " + path);
    const size_t value = begin + std::strlen(marker);
    const size_t end = output.find_first_of("\r\n", value);
    const std::string identifier = output.substr(value, end == std::string::npos ? end : end - value);
    if (identifier.empty()) throw Error("ldid reported an empty code identifier for " + path);
    return identifier;
}

void signMachOs(const std::vector<std::string> &paths) {
    const char *ldid = installedLdid();
    if (!ldid) throw Error("ldid is required to sign the modified application");
    if (::mkdir(kStateDirectory, 0755) != 0 && errno != EEXIST) {
        throw Error(errnoMessage("create signing state directory"));
    }
    const std::string signingTemporary = kSigningTemporary;
    for (const std::string &path : paths) {
        const std::string identifier = codeDirectoryIdentifier(ldid, path);
        try {
            copyFileAtomic(path, signingTemporary);
            const int status = runProcess({ldid, "-M", "-S", "-I" + identifier, signingTemporary});
            if (status != 0) throw Error("ldid failed for " + path + " with status " + std::to_string(status));
            copyFileAtomic(signingTemporary, path);
            ::unlink(signingTemporary.c_str());
        } catch (...) {
            ::unlink(signingTemporary.c_str());
            ::unlink((signingTemporary + ".holocompat.tmp").c_str());
            throw;
        }
    }
    log("info", "atomically signed " + std::to_string(paths.size()) + " compatibility binaries");
}

bool patchBundle(const std::string &bundle, const std::string &shim, bool signAfterPatch) {
    const std::string frameworks = joinPath(bundle, "Frameworks");
    if (::mkdir(frameworks.c_str(), 0755) != 0 && errno != EEXIST) throw Error(errnoMessage("mkdir " + frameworks));
    const std::string installedShim = joinPath(frameworks, "HoloCompat.dylib");
    bool changed = false;
    std::vector<std::string> changedMachOs;
    if (!filesEqual(shim, installedShim)) {
        copyFileAtomic(shim, installedShim);
        changed = true;
        log("info", "installed compatibility shim " + installedShim);
    }

    std::vector<std::string> directories = {bundle};
    while (!directories.empty()) {
        const std::string directory = std::move(directories.back());
        directories.pop_back();
        DIR *handle = ::opendir(directory.c_str());
        if (!handle) throw Error(errnoMessage("open directory " + directory));
        while (dirent *entry = ::readdir(handle)) {
            if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
            const std::string path = joinPath(directory, entry->d_name);
            struct stat metadata {};
            if (::lstat(path.c_str(), &metadata) != 0) {
                ::closedir(handle);
                throw Error(errnoMessage("stat " + path));
            }
            if (S_ISDIR(metadata.st_mode)) {
                directories.push_back(path);
            } else if (S_ISREG(metadata.st_mode)) {
                if (std::strcmp(entry->d_name, "Info.plist") == 0) changed |= lowerPlistMinimum(path);
                if (patchMachOFile(path)) {
                    changed = true;
                    addUnique(changedMachOs, path);
                }
            }
        }
        ::closedir(handle);
    }

    if (signAfterPatch) {
        if (!changedMachOs.empty()) {
            signMachOs(changedMachOs);
            saveSignatureStamp(bundle);
        } else if (!signatureStampMatches(bundle)) {
            addUnique(changedMachOs, mainExecutablePath(bundle));
            addUnique(changedMachOs, joinPath(frameworks, "UnityFramework.framework/UnityFramework"));
            signMachOs(changedMachOs);
            saveSignatureStamp(bundle);
        }
        trustBundle(bundle);
    }
    if (!changed) log("info", "already compatible: " + bundle);
    return changed;
}

std::optional<std::string> bundleIdentifier(const std::string &bundle) {
    try {
        return plistString(joinPath(bundle, "Info.plist"), "CFBundleIdentifier");
    } catch (...) {
        return std::nullopt;
    }
}

std::vector<std::string> installedTargetBundles(const std::string &applicationRoot) {
    std::vector<std::string> result;
    DIR *root = ::opendir(applicationRoot.c_str());
    if (!root) throw Error(errnoMessage("open " + applicationRoot));
    while (dirent *container = ::readdir(root)) {
        if (container->d_name[0] == '.') continue;
        const std::string containerPath = joinPath(applicationRoot, container->d_name);
        DIR *contents = ::opendir(containerPath.c_str());
        if (!contents) continue;
        while (dirent *entry = ::readdir(contents)) {
            if (entry->d_name[0] == '.' || !hasSuffix(entry->d_name, ".app")) continue;
            const std::string bundle = joinPath(containerPath, entry->d_name);
            const auto identifier = bundleIdentifier(bundle);
            if (identifier && *identifier == kBundleID) result.push_back(bundle);
        }
        ::closedir(contents);
    }
    ::closedir(root);
    return result;
}

void usage(const char *program) {
    std::fprintf(stderr,
        "usage:\n"
        "  %s --scan [--application-root PATH] [--shim PATH] [--no-sign]\n"
        "  %s --patch-bundle APP_PATH --shim PATH [--no-sign]\n",
        program, program);
}

}  // namespace

int main(int argc, char **argv) {
    std::optional<std::string> bundle;
    std::string shim = kInstalledShim;
    std::string applicationRoot = kApplicationRoot;
    bool scan = false;
    bool signAfterPatch = true;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--scan") {
            scan = true;
        } else if (argument == "--no-sign") {
            signAfterPatch = false;
        } else if (argument == "--shim" && index + 1 < argc) {
            shim = argv[++index];
        } else if (argument == "--application-root" && index + 1 < argc) {
            applicationRoot = argv[++index];
        } else if (argument == "--patch-bundle" && index + 1 < argc) {
            bundle = argv[++index];
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (scan == bundle.has_value() || ::access(shim.c_str(), R_OK) != 0) {
        usage(argv[0]);
        if (::access(shim.c_str(), R_OK) != 0) log("error", "cannot read shim " + shim);
        return 2;
    }

    try {
        if (bundle) {
            patchBundle(*bundle, shim, signAfterPatch);
        } else {
            for (const std::string &installed : installedTargetBundles(applicationRoot)) {
                patchBundle(installed, shim, signAfterPatch);
            }
        }
        return 0;
    } catch (const std::exception &exception) {
        log("error", exception.what());
        return 1;
    }
}
