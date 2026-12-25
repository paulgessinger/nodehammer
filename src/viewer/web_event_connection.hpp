#pragma once

#include <viewer/viewer_connection.hpp>

namespace nodehammer::viewer {

/// Local debugging in a standalone browser. The JS shell owns the HTTP
/// connection and delivers individual records to the viewer's mailbox.
[[nodiscard]] std::shared_ptr<ViewerConnection> makeWebEventConnection();

} // namespace nodehammer::viewer
