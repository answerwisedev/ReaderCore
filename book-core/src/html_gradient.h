#pragma once
#include "book/core/html_document.h"
#include <litehtml/background.h>

namespace bookcore::html::paint {
std::shared_ptr<Gradient> gradient(const litehtml::background_layer::gradient_base& source,
                                   CommandKind kind, std::array<float, 4> geometry);
}
