#include <viewer/publisher.hpp>

#include <viewer/platform.hpp>
#include <viewer/ui/ui_context.hpp>
#include <viewer/web_package.hpp>

#include <exception>
#include <stdexcept>
#include <utility>

namespace nodehammer::viewer {

struct Publisher::Impl {
    struct Pending {
        WebPackage package;
        platform::Platform &platform;
    };
    std::optional<Pending> pending;
    std::exception_ptr failure;
    bool downloaded{};
};

Publisher::Publisher() : impl_(std::make_unique<Impl>()) {}
Publisher::~Publisher() = default;

void Publisher::applySiteDefaults(ui::PublishDialog &target, const platform::Platform &platform,
                                  bool locked) const {
    auto site = platform.publishedSite();
    target.published = std::move(site.events);
    target.locked_copy = locked;
    target.lock = site.lock;
    target.title = std::move(site.title);
    target.view_defaults = std::move(site.view_defaults);
    target.omitted_settings = site.omitted_settings;
    if (!target.published.source.empty()) {
        target.source = ui::PublishSource::Published;
    }
}

void Publisher::bindPicker(ui::UiActions &actions, platform::Platform &platform) {
    actions.pick_publish_path = [this, &platform](ui::PublishPath) {
        platform.choosePublishFile(++picker_request_);
    };
}

bool Publisher::onPublishFile(std::uint32_t request, std::string_view name,
                              std::string_view error) {
    if (!draft || draft->busy || request != picker_request_) {
        return false;
    }
    draft->recording = error.empty() ? name : std::string_view{};
    draft->recordingChanged();
    draft->error = error;
    return true;
}

void Publisher::start(platform::Platform &platform, std::vector<std::byte> bytes,
                      web::PublicationEvents options, const std::filesystem::path &) {
    const bool reuse = draft->source == ui::PublishSource::Published;
    std::optional<bool> nhe;
    if (draft->source != ui::PublishSource::Project) {
        nhe = !draft->isJson();
    }
    impl_->pending.emplace(
        Impl::Pending{WebPackage(std::move(bytes), draft->outputLocked(), std::move(options), nhe,
                                 draft->title, draft->view_defaults),
                      platform});
    try {
        platform.fetchRuntimeForPublish(nhe.has_value(), reuse);
    } catch (...) {
        impl_->pending.reset();
        throw;
    }
}

void Publisher::addPackageFile(std::string_view name, std::span<const std::byte> bytes) try {
    if (impl_->pending) {
        impl_->pending->package.add(name, bytes);
    }
} catch (...) {
    // The remaining callbacks belong to the same batch. Preserve the first
    // failure and ignore further files until the dialog can offer a retry.
    impl_->pending.reset();
    impl_->failure = std::current_exception();
}

void Publisher::finalizePackage(std::string_view error) try {
    if (!impl_->pending) {
        return;
    }
    auto pending = std::move(*impl_->pending);
    impl_->pending.reset();
    if (!error.empty()) {
        throw std::runtime_error(std::string{error});
    }
    // Initiate the download from the fetch callback even in a background tab.
    auto zip = pending.package.finish();
    pending.platform.downloadArchive("nodehammer-package.zip", zip);
    impl_->downloaded = true;
} catch (...) {
    impl_->failure = std::current_exception();
}

std::optional<std::string> Publisher::poll() {
    if (impl_->failure) {
        std::rethrow_exception(std::exchange(impl_->failure, {}));
    }
    if (!std::exchange(impl_->downloaded, false)) {
        return std::nullopt;
    }
    return "Package download started. Unzip it onto any static host.";
}

void Publisher::close(platform::Platform &platform) {
    platform.clearPublishFile();
    ++picker_request_;
    draft.reset();
}

} // namespace nodehammer::viewer
