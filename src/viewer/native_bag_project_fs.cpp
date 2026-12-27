#include <viewer/native_bag_project_fs.hpp>

#include <detail/file_io.hpp>
#include <viewer/archive_export.hpp>
#include <viewer/filesystem_project_fs.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace nodehammer::viewer {

namespace {

long long currentPid() {
#if defined(_WIN32)
    return static_cast<long long>(_getpid());
#else
    return static_cast<long long>(::getpid());
#endif
}

char asciiLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string asciiLowerCopy(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(asciiLower(c));
    }
    return out;
}

/// Allocate a unique storage directory name. PID + a
/// process-static counter + a wall-clock nanosecond suffix make collisions
/// vanishingly unlikely without needing a UUID dependency.
std::string storageName() {
    static std::atomic<std::uint64_t> counter{0};
    const auto n = counter.fetch_add(1, std::memory_order_relaxed);
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    return std::format("nodehammer-bag-{}-{}-{}", currentPid(), n, ns);
}

bool isSaveDirectory(std::string_view name) {
    constexpr std::string_view prefix = ".nodehammer-save-";
    if (!name.starts_with(prefix)) {
        return false;
    }
    name.remove_prefix(prefix.size());
    const auto dash = name.find('-');
    const auto digits = [](std::string_view field) {
        return !field.empty() && field.find_first_not_of("0123456789") == std::string_view::npos;
    };
    return dash != std::string_view::npos && digits(name.substr(0, dash)) &&
           digits(name.substr(dash + 1));
}

// Only run while holding the slot lock. An interrupted writeBytesAtomic
// leaves an empty directory or a single regular file named "payload".
// Ignore links and anything with unexpected contents. Never recurse.
void clearAbandonedSaves(const std::filesystem::path &active) {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (fs::directory_iterator it(active, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (!fs::is_directory(it->symlink_status(ignored)) ||
            !isSaveDirectory(it->path().filename().string())) {
            continue;
        }
        fs::directory_iterator child(it->path(), ignored);
        if (ignored) {
            continue;
        }
        if (child != end) {
            const auto payload = child->path();
            if (payload.filename() != "payload" ||
                !fs::is_regular_file(child->symlink_status(ignored)) ||
                fs::hard_link_count(payload, ignored) != 1) {
                continue;
            }
            child.increment(ignored);
            if (ignored || child != end) {
                continue;
            }
            fs::remove(payload, ignored);
        }
        fs::remove(it->path(), ignored);
    }
}

} // namespace

struct NativeBagProjectFs::Impl {
    std::filesystem::path storage_dir;
    ProjectManifest roots;
    std::optional<ProjectManifest> warned_roots;
    // Keep this descriptor open for the entire session. An OS lock survives
    // overlapping viewers and releases automatically even on a crash.
    int lock_fd{-1};

    bool lock(const std::filesystem::path &path) {
#if defined(_WIN32)
        return _wsopen_s(&lock_fd, path.c_str(), _O_RDWR | _O_CREAT | _O_NOINHERIT, _SH_DENYRW,
                         _S_IREAD | _S_IWRITE) == 0;
#else
        lock_fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        return lock_fd >= 0 && ::flock(lock_fd, LOCK_EX | LOCK_NB) == 0;
#endif
    }

    ~Impl() {
        if (lock_fd >= 0) {
#if defined(_WIN32)
            _close(lock_fd);
#else
            ::close(lock_fd);
#endif
        }
    }

    std::unique_ptr<FilesystemProjectFs> inner;

    /// Per-file display entries, in addition order. Mirrors the in-memory
    /// bag's `progress()` for the project panel.
    std::vector<ProjectProgress> entries;
    std::vector<std::string> warning_msgs;

    /// Sticky-once-set: storage-dir creation, write, or read failures flip
    /// this true. The actual message is pushed to the LogSink at the moment
    /// of failure; we don't retain it here. `inner` may also drive Error
    /// independently (read failures during resolve), but its `status()` is
    /// always Ready today, so this flag is the only thing `status()` reads.
    bool errored{false};

    void recordOrReplaceEntry(std::string_view filename, std::size_t size) {
        const auto key = asciiLowerCopy(filename);
        for (auto &p : entries) {
            if (asciiLowerCopy(p.url) == key) {
                p.url = std::string{filename};
                p.bytes_total = static_cast<std::uint64_t>(size);
                p.bytes_done = p.bytes_total;
                p.done = true;
                p.failed = false;
                return;
            }
        }
        ProjectProgress p;
        p.url = std::string{filename};
        p.done = true;
        p.bytes_total = static_cast<std::uint64_t>(size);
        p.bytes_done = p.bytes_total;
        entries.push_back(std::move(p));
    }

    /// If a prior drop wrote the same basename under a different literal
    /// case, retire it only after committing the replacement. On a
    /// case-insensitive volume both names already denote the new file.
    void removeStaleCaseVariant(std::string_view filename) const {
        const auto key = asciiLowerCopy(filename);
        for (const auto &p : entries) {
            if (asciiLowerCopy(p.url) == key && p.url != filename) {
                std::error_code ec;
                const auto old = storage_dir / p.url;
                if (!std::filesystem::equivalent(old, storage_dir / filename, ec) && !ec) {
                    std::filesystem::remove(old, ec);
                }
                return;
            }
        }
    }
};

NativeBagProjectFs::NativeBagProjectFs() : impl_(std::make_unique<Impl>()) {
    impl_->storage_dir = std::filesystem::temp_directory_path() / storageName();
    std::error_code ec;
    if (!std::filesystem::create_directory(impl_->storage_dir, ec)) {
        pushError("failed to create bag storage dir " + impl_->storage_dir.string() + ": " +
                  ec.message());
        impl_->storage_dir.clear();
        impl_->errored = true;
        return;
    }
    impl_->inner = std::make_unique<FilesystemProjectFs>(
        impl_->storage_dir, FilesystemProjectFs::Options{.skip_hidden_files = false});
}

NativeBagProjectFs::NativeBagProjectFs(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<NativeBagProjectFs>
NativeBagProjectFs::openSession(const std::filesystem::path &slot, bool restore,
                                std::string *warning) {
    namespace fs = std::filesystem;
    if (warning) {
        warning->clear();
    }
    const auto fail = [&](std::string_view reason) -> std::unique_ptr<NativeBagProjectFs> {
        if (warning) {
            *warning = std::format("Could not open loose-file recovery at {}. {}",
                                   slot.empty() ? "(unknown location)" : slot.string(), reason);
        }
        return nullptr;
    };
    if (!slot.is_absolute()) {
        return fail("The application data directory is unavailable.");
    }
    try {
        const auto active = slot / "current";
        const auto files = active / "files";
        if (restore && !fs::exists(fs::symlink_status(slot))) {
            return nullptr;
        }
        fs::create_directories(slot);
        auto impl = std::make_unique<Impl>();
        if (fs::is_symlink(slot) || fs::is_symlink(slot / "lock")) {
            return fail("The recovery directory or lock is a symbolic link.");
        }
        if (!impl->lock(slot / "lock")) {
            return fail("Another viewer may be using the project, or access is denied.");
        }
        if (fs::is_symlink(active) || fs::is_symlink(files)) {
            return fail("The project directory is a symbolic link.");
        }
        if (restore && !fs::exists(active)) {
            return nullptr;
        }
        fs::create_directories(files);
        clearAbandonedSaves(active);
        for (const auto &entry : fs::directory_iterator(files)) {
            if (!restore) {
                return fail("A saved project already occupies this directory.");
            }
            if (!fs::is_regular_file(entry.symlink_status())) {
                return fail("The project contains an unexpected directory or link.");
            }
            if (!std::ifstream(entry.path(), std::ios::binary)) {
                return fail("Cannot read " + entry.path().filename().string() + ".");
            }
            impl->recordOrReplaceEntry(entry.path().filename().string(), entry.file_size());
        }
        if (restore && impl->entries.empty()) {
            return nullptr;
        }
        const auto roots_path = active / "roots.toml";
        if (restore && fs::is_regular_file(fs::symlink_status(roots_path))) {
            const auto bytes = detail::file_io::readFile(roots_path);
            impl->roots = parseProjectManifest(bytes).value_or(ProjectManifest{});
        }
        impl->storage_dir = files;
        impl->inner = std::make_unique<FilesystemProjectFs>(
            files, FilesystemProjectFs::Options{.skip_hidden_files = false});
        return std::unique_ptr<NativeBagProjectFs>(new NativeBagProjectFs(std::move(impl)));
    } catch (const std::exception &error) {
        return fail(error.what());
    }
}

bool NativeBagProjectFs::persistent() const { return impl_->lock_fd >= 0; }

const ProjectManifest &NativeBagProjectFs::roots() const { return impl_->roots; }

void NativeBagProjectFs::rememberRoots(const ProjectManifest &roots) {
    const auto matches = [&](const ProjectManifest &other) {
        return roots.config_key == other.config_key && roots.geometry_key == other.geometry_key;
    };
    if (!persistent() || impl_->entries.empty() || matches(impl_->roots)) {
        impl_->warned_roots.reset();
        return;
    }
    const auto text = serializeProjectManifest(roots);
    std::string err;
    if (!writeBytesAtomic(storageDir().parent_path() / "roots.toml", std::as_bytes(std::span{text}),
                          err)) {
        // Retry on the next persistence tick, but warn once per selection.
        if (!impl_->warned_roots || !matches(*impl_->warned_roots)) {
            impl_->warned_roots = roots;
            pushWarning("Could not save project roots: " + err);
        }
        return;
    }
    impl_->warned_roots.reset();
    impl_->roots = roots;
}

bool NativeBagProjectFs::discardSession() {
    namespace fs = std::filesystem;
    if (!persistent()) {
        return true;
    }
    // A single rename withdraws the whole session from recovery. Clean up
    // only the files we own, never recursively remove an arbitrary tree.
    const auto active = storageDir().parent_path();
    const auto retired = active.parent_path() / storageName();
    std::error_code ec;
    if (fs::is_symlink(active.parent_path(), ec) || ec || fs::is_symlink(active, ec) || ec ||
        fs::is_symlink(storageDir(), ec) || ec) {
        return false;
    }
    clearAbandonedSaves(active);
    fs::rename(active, retired, ec);
    if (ec) {
        return false;
    }
    for (const auto &entry : impl_->entries) {
        fs::remove(retired / "files" / entry.url, ec);
    }
    fs::remove(retired / "files", ec);
    fs::remove(retired / "roots.toml", ec);
    fs::remove(retired, ec);
    return true;
}

NativeBagProjectFs::~NativeBagProjectFs() {
    if (persistent() || impl_->storage_dir.empty()) {
        return;
    }
    try {
        std::error_code ec;
        std::filesystem::remove_all(impl_->storage_dir, ec);
    } catch (...) {
        // Dtor must not throw; OS temp reaping handles whatever we leak.
    }
}

void NativeBagProjectFs::poll() {
    if (impl_->inner) {
        impl_->inner->poll();
    }
}

ProjectFsStatus NativeBagProjectFs::status() const {
    if (impl_->errored || !impl_->inner) {
        return ProjectFsStatus::Error;
    }
    return impl_->inner->status();
}

std::span<const ProjectProgress> NativeBagProjectFs::progress() const {
    return {impl_->entries.data(), impl_->entries.size()};
}

std::span<const std::string> NativeBagProjectFs::warnings() const {
    return {impl_->warning_msgs.data(), impl_->warning_msgs.size()};
}

std::uint64_t NativeBagProjectFs::generation() const {
    return impl_->inner ? impl_->inner->generation() : 0;
}

std::span<const DirNode> NativeBagProjectFs::list(std::string_view dir) const {
    return impl_->inner ? impl_->inner->list(dir) : std::span<const DirNode>{};
}

void NativeBagProjectFs::rescan() {
    if (impl_->inner) {
        impl_->inner->rescan();
    }
}

ResolveResult NativeBagProjectFs::resolve(std::string_view key) const {
    if (!impl_->inner) {
        return ResolveResult{
            ResolveStatus::Error, {}, std::string{key}, "native bag storage unavailable"};
    }
    auto r = impl_->inner->resolve(key);
    if (r.status != ResolveStatus::Missing) {
        return r;
    }
    // Subdir fallback: includes like `subdir/foo.toml` collapse to the
    // basename when the user dropped `foo.toml` flat at the bag root.
    auto basename = std::filesystem::path{key}.filename().string();
    if (basename.empty() || basename == std::string{key}) {
        return r;
    }
    auto fb = impl_->inner->resolve(basename);
    if (fb.status == ResolveStatus::Ready) {
        // Re-key the result so callers see the key they asked for.
        fb.file.key = std::string{key};
    }
    return fb;
}

ProjectDropDecision NativeBagProjectFs::planAddPath(const std::filesystem::path &path) const {
    return planAddBytes(path.filename().string(), {});
}

ProjectDropDecision NativeBagProjectFs::planAddBytes(std::string_view filename,
                                                     std::span<const std::byte> /*bytes*/) const {
    using enum ProjectDropDecision::Kind;
    if (filename.empty()) {
        return ProjectDropDecision{
            Reject, "Cannot add file", "Dropped files must have a filename.", "OK", {},
        };
    }
    const auto key = asciiLowerCopy(filename);
    bool exists = false;
    for (const auto &p : impl_->entries) {
        if (asciiLowerCopy(p.url) == key) {
            exists = true;
            break;
        }
    }
    if (!exists) {
        return ProjectDropDecision{Accept, {}, {}, {}, {}};
    }
    return ProjectDropDecision{
        Confirm,
        "Replace existing file?",
        "A file named \"" + std::string{filename} +
            "\" already exists in this project.\n\nReplace it with the newly added file?",
        "Replace",
        "Cancel",
    };
}

void NativeBagProjectFs::addBytes(std::string_view filename, std::span<const std::byte> bytes) {
    if (filename.empty() || !impl_->inner) {
        return;
    }
    // Reject anything that looks like a path: native bag is flat-content
    // by design, matching the in-memory bag.
    if (filename.find('/') != std::string_view::npos ||
        filename.find('\\') != std::string_view::npos ||
        filename.find('\0') != std::string_view::npos ||
        std::filesystem::path{filename}.has_root_name() || filename == "." || filename == "..") {
        return;
    }

    const auto key = asciiLowerCopy(filename);
    bool replacing = false;
    for (const auto &p : impl_->entries) {
        if (asciiLowerCopy(p.url) == key) {
            replacing = true;
            break;
        }
    }
    const auto target = impl_->storage_dir / std::filesystem::path{filename};
    std::string err;
    if (!writeBytesAtomic(target, bytes, err, impl_->storage_dir.parent_path())) {
        pushError(std::string{"failed to write "} + target.string() + ": " + err);
        impl_->errored = true;
        return;
    }
    if (replacing) {
        impl_->removeStaleCaseVariant(filename);
        auto msg = "replaced " + std::string{filename};
        impl_->warning_msgs.push_back(msg);
        pushWarning(std::move(msg));
    }
    impl_->recordOrReplaceEntry(filename, bytes.size());
    impl_->inner->rescan();
}

void NativeBagProjectFs::addPath(const std::filesystem::path &path) {
    if (path.empty() || !impl_->inner) {
        return;
    }
    std::vector<std::byte> contents;
    try {
        contents = detail::file_io::readFile(path);
    } catch (const std::exception &e) {
        pushError(std::string{"failed to read "} + path.string() + ": " + e.what());
        impl_->errored = true;
        return;
    }
    addBytes(path.filename().string(), contents);
}

const std::filesystem::path &NativeBagProjectFs::storageDir() const { return impl_->storage_dir; }

} // namespace nodehammer::viewer
