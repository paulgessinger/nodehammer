#include "event_json.hpp"

#include <unordered_set>

namespace nodehammer::event_json {
namespace {
// Keep only one event's intermediate JSON tree. The DOM parser's filter
// callback scans every preceding sibling after each object, which makes
// duplicate detection quadratic for long calorimeter arrays.
class EventParser final : public nlohmann::json_sax<Json> {
  public:
    EventParser(Context &reader, std::vector<EventScene> &events, const ReadEvent &readEvent)
        : reader_(reader), events_(events), readEvent_(readEvent), source_(reader.path) {}

    bool null() override { return value(nullptr); }
    bool boolean(bool v) override { return value(v); }
    bool number_integer(number_integer_t v) override { return value(v); }
    bool number_unsigned(number_unsigned_t v) override { return value(v); }
    bool number_float(number_float_t v, const string_t &) override { return value(v); }
    bool string(string_t &v) override { return value(std::move(v)); }
    bool binary(binary_t &) override { reader_.fail("Unexpected binary value in JSON"); }
    bool start_array(std::size_t) override { return start(Json::array()); }
    bool start_object(std::size_t) override { return start(Json::object()); }
    bool end_array() override { return finish(); }
    bool end_object() override { return finish(); }
    bool key(string_t &name) override {
        stack_.back().key = std::move(name);
        if (stack_.size() == 1) {
            reader_.path = stack_.back().key;
            if (!keys_.insert(reader_.path).second) {
                reader_.fail("Duplicate event key");
            }
        }
        return true;
    }
    bool parse_error(std::size_t, const string_t &, const Json::exception &e) override {
        reader_.fail(e.what());
    }

  private:
    struct Frame {
        Json data;
        std::string key;
    };
    Context &reader_;
    std::vector<EventScene> &events_;
    const ReadEvent &readEvent_;
    std::string source_;
    std::vector<Frame> stack_;
    std::unordered_set<std::string> keys_;

    bool start(Json data) {
        if (stack_.size() >= 128) {
            reader_.fail("Event JSON nesting is too deep");
        }
        if (stack_.size() < 2) {
            reader_.object(data);
        }
        stack_.push_back({std::move(data), {}});
        return true;
    }

    bool finish() {
        auto data = std::move(stack_.back().data);
        stack_.pop_back();
        return stack_.empty() || value(std::move(data));
    }

    bool value(Json j) {
        if (stack_.empty()) {
            reader_.fail("Expected an event map");
        }
        auto &[parent, name] = stack_.back();
        if (stack_.size() == 1) {
            reader_.object(j);
            auto scene = std::make_shared<detail::EventData>();
            scene->key = std::move(name);
            readEvent_(j, *scene);
            events_.push_back(detail::EventAccess::freeze(std::move(scene)));
            reader_.path = source_;
        } else if (parent.is_array()) {
            parent.push_back(std::move(j));
        } else if (!parent.emplace(name, std::move(j)).second) {
            reader_.fail("Duplicate key '" + name + "'");
        }
        return true;
    }
};

} // namespace

void readEventMap(std::string_view input, Context &context, std::vector<EventScene> &events,
                  const ReadEvent &readEvent) {
    try {
        EventParser parser(context, events, readEvent);
        Json::sax_parse(input, &parser);
    } catch (const Json::exception &e) {
        context.fail(e.what());
    }
}

} // namespace nodehammer::event_json
