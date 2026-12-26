#pragma once
#include <QString>

namespace memo {
// Use the plugin's catalog only. The application test target supplies English text.
QString text(const char *source);
} // namespace memo
