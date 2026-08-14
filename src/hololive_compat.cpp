#include <copyfile.h>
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
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>


#ifndef HOLOCOMPAT_PREFIX
#define HOLOCOMPAT_PREFIX "/var/jb"
#endif

namespace {

constexpr const char *kBundleID = "game.qualiarts.hololive.dreams.com";
constexpr const char *kApplicationRoot = "/var/containers/Bundle/Application";
constexpr const char *kInstalledShim = HOLOCOMPAT_PREFIX "/usr/lib/hololive-compat/HoloCompat.dylib";
constexpr const char *kShimLoadPath = "@rpath/HoloCompat.dylib";
constexpr const char *kSwiftFoundationPath = "/usr/lib/swift/libswiftFoundation.dylib";
constexpr const char *kTrollStoreBundleID = "com.opa334.TrollStore";
constexpr const char *kTrollStoreMarker = "_TrollStore";
constexpr const char *kTrollStoreHelperName = "trollstorehelper";
constexpr const char *kTrollStoreLdidName = "ldid";
constexpr const char *kZipPath = HOLOCOMPAT_PREFIX "/usr/bin/zip";
constexpr const char *kCompatibilityMarkerName = ".hololive-compat";
constexpr const char *kCompatibilityRevision = "1\n";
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

std::string parentPath(const std::string &path) {
    const size_t end = path.find_last_not_of('/');
    if (end == std::string::npos) return "/";
    const size_t slash = path.find_last_of('/', end);
    if (slash == std::string::npos) return ".";
    return slash == 0 ? "/" : path.substr(0, slash);
}

std::string baseName(const std::string &path) {
    const size_t end = path.find_last_not_of('/');
    if (end == std::string::npos) return {};
    const size_t slash = path.find_last_of('/', end);
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    return path.substr(start, end - start + 1);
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

bool fileContentsEqual(const std::string &path, const char *expected) {
    struct stat metadata {};
    const size_t expectedSize = std::strlen(expected);
    if (::stat(path.c_str(), &metadata) != 0 || static_cast<size_t>(metadata.st_size) != expectedSize) return false;
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    std::vector<uint8_t> bytes(expectedSize);
    size_t offset = 0;
    while (offset != bytes.size()) {
        const ssize_t count = ::read(fd, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            ::close(fd);
            return false;
        }
        offset += static_cast<size_t>(count);
    }
    ::close(fd);
    return std::memcmp(bytes.data(), expected, expectedSize) == 0;
}

void runProcess(const std::string &executable, const std::vector<std::string> &arguments,
                const char *workingDirectory = nullptr) {
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 2);
    argv.push_back(const_cast<char *>(executable.c_str()));
    for (const std::string &argument : arguments) argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);

    const pid_t child = ::fork();
    if (child < 0) throw Error(errnoMessage("fork " + executable));
    if (child == 0) {
        if (workingDirectory != nullptr && ::chdir(workingDirectory) != 0) {
            std::fprintf(stderr, "hololive-compat[error]: chdir %s: %s\n", workingDirectory, std::strerror(errno));
            ::_exit(127);
        }
        ::execv(executable.c_str(), argv.data());
        std::fprintf(stderr, "hololive-compat[error]: exec %s: %s\n", executable.c_str(), std::strerror(errno));
        ::_exit(127);
    }

    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
        if (errno == EINTR) continue;
        throw Error(errnoMessage("wait for " + executable));
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return;
    if (WIFEXITED(status)) {
        throw Error(executable + " exited with status " + std::to_string(WEXITSTATUS(status)));
    }
    if (WIFSIGNALED(status)) {
        throw Error(executable + " terminated by signal " + std::to_string(WTERMSIG(status)));
    }
    throw Error(executable + " terminated unexpectedly");
}

void removeTree(const std::string &path) {
    struct stat metadata {};
    if (::lstat(path.c_str(), &metadata) != 0) return;
    if (S_ISDIR(metadata.st_mode)) {
        DIR *directory = ::opendir(path.c_str());
        if (directory != nullptr) {
            while (dirent *entry = ::readdir(directory)) {
                if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
                removeTree(joinPath(path, entry->d_name));
            }
            ::closedir(directory);
        }
        (void)::rmdir(path.c_str());
    } else {
        (void)::unlink(path.c_str());
    }
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        char pattern[] = "/var/tmp/hololive-compat.XXXXXX";
        char *created = ::mkdtemp(pattern);
        if (created == nullptr) throw Error(errnoMessage("create temporary directory"));
        path_ = created;
    }

    ~TemporaryDirectory() { removeTree(path_); }

    TemporaryDirectory(const TemporaryDirectory &) = delete;
    TemporaryDirectory &operator=(const TemporaryDirectory &) = delete;

    const std::string &path() const { return path_; }

private:
    std::string path_;
};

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
    const bool exists = ::stat(path.c_str(), &metadata) == 0;
    if (!exists && errno != ENOENT) throw Error(errnoMessage("stat " + path));
    const mode_t mode = exists ? metadata.st_mode & 07777 : 0644;
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) throw Error(errnoMessage("create " + temporary));
    try {
        writeAll(fd, bytes, size);
        if (::fsync(fd) != 0) throw Error(errnoMessage("fsync " + temporary));
        if (exists) (void)::fchown(fd, metadata.st_uid, metadata.st_gid);
        (void)::fchmod(fd, mode);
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

bool patchBundle(const std::string &bundle, const std::string &shim);


bool patchBundle(const std::string &bundle, const std::string &shim) {
    const std::string frameworks = joinPath(bundle, "Frameworks");
    if (::mkdir(frameworks.c_str(), 0755) != 0 && errno != EEXIST) throw Error(errnoMessage("mkdir " + frameworks));
    const std::string installedShim = joinPath(frameworks, "HoloCompat.dylib");
    bool changed = false;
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
                changed |= patchMachOFile(path);
            }
        }
        ::closedir(handle);
    }

    const std::string marker = joinPath(bundle, kCompatibilityMarkerName);
    if (!fileContentsEqual(marker, kCompatibilityRevision)) {
        writeFileAtomic(marker, reinterpret_cast<const uint8_t *>(kCompatibilityRevision),
                        std::strlen(kCompatibilityRevision));
        changed = true;
        log("info", "recorded compatibility revision in " + marker);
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

std::vector<std::string> installedBundlesWithIdentifier(const std::string &applicationRoot,
                                                        const char *targetIdentifier) {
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
            if (identifier && *identifier == targetIdentifier) result.push_back(bundle);
        }
        ::closedir(contents);
    }
    ::closedir(root);
    return result;
}

std::vector<std::string> installedTargetBundles(const std::string &applicationRoot) {
    return installedBundlesWithIdentifier(applicationRoot, kBundleID);
}

struct TrollStoreTools {
    std::string helper;
    std::string ldid;
};

std::optional<TrollStoreTools> trollStoreTools(const std::string &applicationRoot) {
    for (const std::string &bundle : installedBundlesWithIdentifier(applicationRoot, kTrollStoreBundleID)) {
        const std::string helper = joinPath(bundle, kTrollStoreHelperName);
        const std::string ldid = joinPath(bundle, kTrollStoreLdidName);
        if (::access(helper.c_str(), X_OK) == 0 && ::access(ldid.c_str(), X_OK) == 0) {
            return TrollStoreTools{helper, ldid};
        }
    }
    return std::nullopt;
}

bool isTrollStoreBundle(const std::string &bundle) {
    return ::access(joinPath(parentPath(bundle), kTrollStoreMarker).c_str(), F_OK) == 0;
}

void patchTrollStoreBundle(const std::string &bundle, const std::string &shim,
                           const std::string &applicationRoot) {
    const auto tools = trollStoreTools(applicationRoot);
    if (!tools) throw Error("TrollStore installation found, but its signing tools are unavailable");
    if (::access(kZipPath, X_OK) != 0) throw Error(errnoMessage(std::string("execute ") + kZipPath));

    TemporaryDirectory workspace;
    const std::string payload = joinPath(workspace.path(), "Payload");
    if (::mkdir(payload.c_str(), 0755) != 0) throw Error(errnoMessage("create " + payload));
    const std::string stagedBundle = joinPath(payload, baseName(bundle));
    log("info", "staging TrollStore bundle " + bundle);
    const copyfile_flags_t flags = COPYFILE_ALL | COPYFILE_RECURSIVE | COPYFILE_NOFOLLOW | COPYFILE_CLONE;
    if (::copyfile(bundle.c_str(), stagedBundle.c_str(), nullptr, flags) != 0) {
        throw Error(errnoMessage("stage " + bundle));
    }

    patchBundle(stagedBundle, shim);

    // A modified TrollStore signature still carries its custom certificate chain.
    // Ad-hoc signing first prevents TrollStore from mistaking it for an unchanged pre-signed app.
    runProcess(tools->ldid, {"-s", stagedBundle});

    const std::string archive = joinPath(workspace.path(), "hololive-compat.ipa");
    runProcess(kZipPath, {"-q", "-r", "-0", "-y", archive, "Payload"}, workspace.path().c_str());
    runProcess(tools->helper, {"install", "force", archive});
    log("info", "TrollStore re-signed and installed compatible bundle " + bundle);
}

void patchInstalledBundle(const std::string &bundle, const std::string &shim,
                          const std::string &applicationRoot) {
    const std::string marker = joinPath(bundle, kCompatibilityMarkerName);
    const std::string installedShim = joinPath(joinPath(bundle, "Frameworks"), "HoloCompat.dylib");
    if (fileContentsEqual(marker, kCompatibilityRevision) && ::access(installedShim.c_str(), R_OK) == 0) {
        return;
    }
    if (isTrollStoreBundle(bundle)) {
        patchTrollStoreBundle(bundle, shim, applicationRoot);
    } else {
        patchBundle(bundle, shim);
    }
}

void usage(const char *program) {
    std::fprintf(stderr,
        "usage:\n"
        "  %s --scan [--settle-seconds N] [--application-root PATH] [--shim PATH]\n"
        "  %s --patch-bundle APP_PATH --shim PATH\n",
        program, program);
}

}  // namespace

int main(int argc, char **argv) {
    std::optional<std::string> bundle;
    std::string shim = kInstalledShim;
    std::string applicationRoot = kApplicationRoot;
    unsigned int settleSeconds = 0;
    bool scan = false;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--scan") {
            scan = true;
        } else if (argument == "--settle-seconds" && index + 1 < argc) {
            char *end = nullptr;
            errno = 0;
            const unsigned long value = std::strtoul(argv[++index], &end, 10);
            if (errno != 0 || end == argv[index] || *end != '\0' || value > 300) {
                usage(argv[0]);
                return 2;
            }
            settleSeconds = static_cast<unsigned int>(value);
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

    if (scan == bundle.has_value() || (!scan && settleSeconds != 0) || ::access(shim.c_str(), R_OK) != 0) {
        usage(argv[0]);
        if (::access(shim.c_str(), R_OK) != 0) log("error", "cannot read shim " + shim);
        return 2;
    }

    try {
        if (bundle) {
            patchBundle(*bundle, shim);
        } else {
            while (settleSeconds != 0) settleSeconds = ::sleep(settleSeconds);
            for (const std::string &installed : installedTargetBundles(applicationRoot)) {
                patchInstalledBundle(installed, shim, applicationRoot);
            }
        }
        return 0;
    } catch (const std::exception &exception) {
        log("error", exception.what());
        return 1;
    }
}
