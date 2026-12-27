#pragma once

#include <viewer/project_fs.hpp>
#include <viewer/project_manifest.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace nodehammer::viewer {

/// Native bag backend: write-through bag whose storage is a real on-disk
/// directory, served by an inner `FilesystemProjectFs`. The default bag
/// is temporary. Interactive sessions can instead hold the exclusive
/// recovery slot across drops and leave it intact on quit or crash.
///
/// Reads delegate to the inner `FilesystemProjectFs` so the OS page
/// cache is the only byte cache (per the §2 "storage layer is the
/// cache" principle). Writes (`addPath`/`addBytes`) write a file to the
/// storage dir, append/replace a `ProjectProgress` entry for the UI,
/// and call `inner.rescan()` to invalidate the per-dir listing cache
/// and bump `generation()`. Replace-on-collision matches the in-memory
/// bag: a second drop of the same basename overwrites the first and
/// emits a `replaced foo.toml` note via `warnings()`.
///
/// `resolve(key)` first delegates to the inner FS; if the exact key is
/// missing and the key contains a slash, it retries with the basename
/// to preserve the in-memory bag's "subdir reference resolves to flat
/// drop" fallback for include graphs whose siblings were dropped flat.
class NativeBagProjectFs final : public ProjectFs {
  public:
    NativeBagProjectFs();
    ~NativeBagProjectFs() override;

    /// Open an existing nonempty session (restore), or start an empty one.
    /// Returns null if busy, unavailable or the slot is in the opposite state.
    /// A missing or empty session on restore leaves `warning` empty.
    static std::unique_ptr<NativeBagProjectFs>
    openSession(const std::filesystem::path &slot, bool restore, std::string *warning = nullptr);
    [[nodiscard]] bool persistent() const;
    [[nodiscard]] const ProjectManifest &roots() const;
    void rememberRoots(const ProjectManifest &roots);

    /// Retire the active session after a confirmed discard or successful export.
    /// Failure leaves it active. On success the caller must release this bag.
    [[nodiscard]] bool discardSession();

    void poll() override;
    ProjectFsStatus status() const override;
    std::span<const ProjectProgress> progress() const override;
    std::string_view name() const override { return "bag"; }
    bool listingIsComplete() const override { return true; }
    std::span<const std::string> warnings() const override;
    ResolveResult resolve(std::string_view key) const override;
    std::uint64_t generation() const override;
    std::span<const DirNode> list(std::string_view dir = {}) const override;
    void rescan() override;

    ProjectDropDecision planAddPath(const std::filesystem::path &path) const override;
    ProjectDropDecision planAddBytes(std::string_view filename,
                                     std::span<const std::byte> bytes) const override;
    void addPath(const std::filesystem::path &path) override;
    void addBytes(std::string_view filename, std::span<const std::byte> bytes) override;

    /// Storage directory exposed for tests. Do not write into it from outside.
    const std::filesystem::path &storageDir() const;

  private:
    struct Impl;
    explicit NativeBagProjectFs(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace nodehammer::viewer
