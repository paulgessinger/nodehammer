#include <viewer/publisher.hpp>

#include <viewer/native_job.hpp>
#include <viewer/platform.hpp>
#include <viewer/publication.hpp>
#include <viewer/ui/ui_context.hpp>

#include <utility>

namespace nodehammer::viewer {

struct Publisher::Impl {
    NativeJob<void> job;
};

Publisher::Publisher() : impl_(std::make_unique<Impl>()) {}
Publisher::~Publisher() = default;

void Publisher::applySiteDefaults(ui::PublishDialog &, const platform::Platform &, bool) const {}

void Publisher::bindPicker([[maybe_unused]] ui::UiActions &actions,
                           [[maybe_unused]] platform::Platform &platform) {
#ifdef NH_VIEWER_NATIVE_DIALOG
    actions.pick_publish_path = [this, &platform](ui::PublishPath field) {
        const auto request = ++picker_request_;
        auto selected = [this, field, request](std::filesystem::path path) {
            if (!draft || draft->busy || request != picker_request_) {
                return;
            }
            auto &dest = field == ui::PublishPath::Recording ? draft->recording
                         : field == ui::PublishPath::Runtime ? draft->runtime
                                                             : draft->destination;
            const auto text = path.u8string();
            dest.assign(text.begin(), text.end());
            if (field == ui::PublishPath::Recording) {
                draft->recordingChanged();
            }
            draft->error.clear();
        };
        platform.pickPublishPath(field != ui::PublishPath::Recording, std::move(selected));
    };
#endif
}

void Publisher::start(platform::Platform &, std::vector<std::byte> bytes,
                      web::PublicationEvents options,
                      const std::filesystem::path &bundled_runtime) {
    const auto path = [](std::string_view text) {
        return std::filesystem::path{std::u8string(text.begin(), text.end())};
    };
    // The worker owns the snapshot and does not access the live dialog.
    const auto recording =
        draft->source == ui::PublishSource::File ? path(draft->recording) : std::filesystem::path{};
    web::LadderInputs runtime{.explicitDir = path(draft->runtime), .embedderDir = bundled_runtime};
    impl_->job.start([bytes = std::move(bytes), target = path(draft->destination), recording,
                      options = std::move(options), lock = draft->lock,
                      runtime = std::move(runtime)] {
        publishNative(bytes, target, recording, options, lock, runtime);
    });
}

std::optional<std::string> Publisher::poll() {
    if (!impl_->job.poll()) {
        return std::nullopt;
    }
    impl_->job.take();
    return "Web package published to " + draft->destination;
}

void Publisher::close(platform::Platform &) {
    ++picker_request_;
    draft.reset();
}

} // namespace nodehammer::viewer
